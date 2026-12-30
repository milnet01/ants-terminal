// See aboutdialogs.h for rationale.

#include "aboutdialogs.h"
#include "antsversion.h"
// cppcheck-suppress missingInclude  // ANTS-1682: generated at build time
#include "build_info.h"  // ANTS-1222: configure-time build metadata
#include "dialogchrome.h"  // ANTS-1766: theme-aware frameless chrome
#include "mcpdversion.h"   // ANTS-5340: the ants-mcpd build line
#include "workerthread.h"
#ifdef ANTS_LUA_PLUGINS
#include "luaengine.h"
#endif

#include <QApplication>
#include <QDir>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QString>
#include <QThread>
#include <QVBoxLayout>
#include <QtCore/qglobal.h>

#include <memory>

namespace {

// Heap-allocated, non-modal QDialog with plain QPushButton — mirrors the
// bg-tasks dialog pattern that does work under our KDE/KWin + Qt 6.11 +
// frameless+translucent parent on Wayland.
//
// Three prior fix attempts failed (0.7.22, 0.7.35, 0.7.49) — each
// diagnosed a symptom rather than the root cause. The actual cause:
// Qt's setModal(true) maps to Qt::ApplicationModal, which Wayland's
// xdg-shell protocol has no equivalent for (QTBUG-79126, QTBUG-90005).
// The "modal" status on Wayland results in click-event grabs that route
// the OK click into the modal-grab handler instead of the button —
// silently dropping it. Not every modal dialog loses clicks: a modal
// QMessageBox::exec() over the same parent took them on KWin 6.8 Wayland with
// Qt 6.12 (ANTS-6633), so this pattern is what the About dialogs need, not a
// rule for every dialog. Removing setModal() and using a plain
// QPushButton (no QDialogButtonBox role-dispatch) restores normal click
// delivery. The dialog is still parented to the MainWindow so the WM
// keeps it on top via xdg_toplevel transient_for, which is enough for
// the About-dialog use case (the user has no business modifying the
// parent while reading version info).
// ANTS-5390 — never smaller than the text. A word-wrapped label reports no
// useful minimum height, so a saved or dragged size below the text clipped
// it; the MCP reload notice makes the body longest. The minimum height is
// what the whole layout needs at the minimum width; setMinimumHeight grows a
// dialog already shorter, and a restored size smaller is clamped by resize().
void fitToText(QDialog *dlg) {
    constexpr int kMinWidth = 560;
    dlg->setMinimumWidth(kMinWidth);
    if (QLayout *top = dlg->layout(); top && top->hasHeightForWidth())
        dlg->setMinimumHeight(top->totalHeightForWidth(kMinWidth));
}

QDialog *makeAboutDialog(QWidget *parent,
                         const QString &windowTitle,
                         const QString &objectNameStem,
                         const QString &htmlBody) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(windowTitle);
    dlg->setObjectName(objectNameStem + QStringLiteral("Dialog"));

    // ANTS-1766 — frameless theme-aware chrome (D1). Uses the active
    // theme (the About entry points carry no themeName). The non-modal
    // + plain-QPushButton Wayland workaround documented above is
    // orthogonal and preserved.
    // ANTS-1842 — resizable + re-center + size persistence (D2–D4).
    auto chrome = DialogChrome::install(dlg, QString(),
                                        /*resizable=*/true,
                                        QStringLiteral("AboutDialog"));
    QWidget *content = chrome.contentArea;

    auto *layout = new QVBoxLayout(content);
    auto *label = new QLabel(htmlBody, dlg);
    label->setObjectName(objectNameStem + QStringLiteral("Body"));
    label->setTextFormat(Qt::RichText);
    // LinksAccessibleByMouse + LinksAccessibleByKeyboard only — no
    // TextSelectableByMouse, so the label doesn't grab focus or
    // intercept mouse events meant for the dialog frame / button.
    label->setTextInteractionFlags(Qt::LinksAccessibleByMouse
                                   | Qt::LinksAccessibleByKeyboard);
    label->setOpenExternalLinks(true);
    label->setWordWrap(true);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch();
    auto *okBtn = new QPushButton(QObject::tr("OK"), dlg);
    okBtn->setObjectName(objectNameStem + QStringLiteral("OkButton"));
    okBtn->setDefault(true);
    okBtn->setAutoDefault(true);
    QObject::connect(okBtn, &QPushButton::clicked, dlg, &QDialog::close);
    btnRow->addWidget(okBtn);

    layout->addWidget(label);
    layout->addLayout(btnRow);

    fitToText(dlg);
    dlg->resize(dlg->minimumSize());
    return dlg;
}

// ANTS-1222: compile-time compiler-id detection. Reflects whatever
// toolchain actually built this TU, not what CMake found at configure
// — the two can differ (env-var overrides, distcc, distro alternative
// chains). Order matters: __clang__ defines __GNUC__ too on most
// platforms, so the Clang branch must come first.
QString compilerInfo() {
#if defined(__clang__)
    return QStringLiteral("Clang %1.%2.%3")
        .arg(__clang_major__).arg(__clang_minor__).arg(__clang_patchlevel__);
#elif defined(__GNUC__)
    return QStringLiteral("GCC %1.%2.%3")
        .arg(__GNUC__).arg(__GNUC_MINOR__).arg(__GNUC_PATCHLEVEL__);
#else
    return QStringLiteral("(unknown compiler)");
#endif
}

// ANTS-5341 — each Claude Code session runs its own ants-mcpd until it
// reconnects. The About lines naming the tabs (matched by process
// ancestry) still on an older copy than `mcpdVersion`; empty when none.
QString staleMcpdLine(const QString &mcpdVersion,
                      const QList<AboutDialogs::TabShells> &tabs) {
    QStringList staleTabs;
    int staleElsewhere = 0;
    for (const mcpd::RunningCopy &copy : mcpd::runningCopies(2000)) {
        if (!mcpd::isStale(copy, mcpdVersion)) continue;
        QString tabTitle;
        for (const AboutDialogs::TabShells &tab : tabs) {
            for (qint64 shell : tab.shellPids)
                if (copy.ancestors.contains(shell)) tabTitle = tab.title;
            if (!tabTitle.isEmpty()) break;
        }
        if (tabTitle.isEmpty()) ++staleElsewhere;
        else if (!staleTabs.contains(tabTitle)) staleTabs.append(tabTitle);
    }
    QString line;
    if (!staleTabs.isEmpty())
        line += QStringLiteral(
            "<br/>⚠ Older Ants MCP in: %1. To update, choose Tools → Claude Code → "
            "Reconnect Ants MCP in Every Session, or type <code>/mcp</code> there and "
            "reconnect <b>ants</b>.")
            .arg(staleTabs.join(QStringLiteral(", ")).toHtmlEscaped());
    if (staleElsewhere > 0)
        line += QStringLiteral(
            "<br/>⚠ Claude Code sessions outside this window running an "
            "older Ants MCP: %1. Tools → Claude Code → Reconnect Ants MCP in Every Session "
            "reaches those in Ants tabs; type <code>/mcp</code> in any other.")
            .arg(staleElsewhere);
    return line;
}

// The About body's Ants MCP lines. ANTS-5340 — ants-mcpd is rebuilt on its
// own, so ask the binary Claude Code launches, fresh on every open: a rebuild
// shows with no relaunch. ANTS-5558 — with the registration's args, so an
// AppImage registered as `$APPIMAGE --mcpd` is asked through AppRun's
// `--mcpd` route. ANTS-7335 — it starts that binary and every running copy,
// so showAboutAnts runs it on a worker thread.
QString mcpdLines(const QString &appDir, const QList<AboutDialogs::TabShells> &tabs) {
    const mcpd::Launch mcpdLaunch = mcpd::locateLaunch(
        QDir::homePath() + QStringLiteral("/.claude.json"), appDir);
    const QString mcpdPath = mcpdLaunch.program;
    const QString mcpdVersion = mcpd::queryVersion(mcpdLaunch, 2000);
    const QString mcpdLine = QStringLiteral("<br/><b>Ants MCP:</b> %1").arg(
        mcpdPath.isEmpty()      ? QStringLiteral("ants-mcpd not found")
        : mcpdVersion.isEmpty() ? QStringLiteral("no version from %1")
                                      .arg(mcpdPath.toHtmlEscaped())
                                : mcpdVersion.toHtmlEscaped());
    return mcpdVersion.isEmpty() ? mcpdLine : mcpdLine + staleMcpdLine(mcpdVersion, tabs);
}

}  // namespace

namespace AboutDialogs {

void showAboutAnts(QWidget *parent, const QList<TabShells> &tabs) {
    const QString qtVer = QString::fromLatin1(qVersion());
    QString luaLine;
#ifdef ANTS_LUA_PLUGINS
    luaLine = QStringLiteral("<br/><b>Lua:</b> %1").arg(LuaEngine::luaVersion());
#endif
    // ANTS-1222: build-info line — date / build type / short SHA /
    // compiler. Surfaces just enough context that bug-report triage
    // doesn't need a follow-up "what build are you on?". Order chosen
    // to lead with what changes most often (date/SHA) and tail with
    // toolchain (rarely surprises). ANTS-1323: extended with HH:MM
    // build-time minute granularity so intra-day rebuilds (common
    // during the weekly rolling-RC cycle) are distinguishable.
    const QString buildLine = QStringLiteral(
        "<br/><b>Build:</b> %1 %2 (%3) · commit %4 · %5")
        .arg(QString::fromLatin1(ANTS_BUILD_DATE),
             QString::fromLatin1(ANTS_BUILD_TIME),
             QString::fromLatin1(ANTS_BUILD_TYPE),
             QString::fromLatin1(ANTS_BUILD_COMMIT),
             compilerInfo());
    const auto body = [=](const QString &mcpLines) { return QStringLiteral(
        "<h3>Ants Terminal</h3>"
        "<p><b>Version:</b> %1<br/>"
        "<b>Qt runtime:</b> %2%3%4%5</p>"
        "<p>A modern, themeable terminal emulator with Lua "
        "plugins. MIT-licensed.</p>"
        "<p>Ants Terminal is an independent project. It is not made by, "
        "affiliated with or endorsed by Anthropic, the maker of Claude "
        "Code.</p>"
        "<p><a href=\"https://github.com/milnet01/ants-terminal\">"
        "https://github.com/milnet01/ants-terminal</a></p>")
        .arg(QString::fromLatin1(ANTS_VERSION), qtVer, luaLine, buildLine, mcpLines); };

    auto *dlg = makeAboutDialog(parent,
                                QStringLiteral("About Ants Terminal"),
                                QStringLiteral("aboutAnts"),
                                body(QStringLiteral("<br/><b>Ants MCP:</b> checking…")));
    dlg->show();
    dlg->raise();
    dlg->activateWindow();

    // ANTS-7335 — the dialog shows first; the Ants MCP lines follow from a
    // worker. A dialog closed before then drops the update with its slot.
    auto lines = std::make_shared<QString>();
    QThread *worker = QThread::create(
        [lines, appDir = QCoreApplication::applicationDirPath(), tabs] {
            *lines = mcpdLines(appDir, tabs);
        });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    QObject::connect(worker, &QThread::finished, dlg, [dlg, lines, body] {
        if (auto *label = dlg->findChild<QLabel *>(QStringLiteral("aboutAntsBody")))
            label->setText(body(*lines));
        fitToText(dlg);
    }, Qt::QueuedConnection);
    startWaitedForAtQuit(worker);
}

void showAboutQt(QWidget *parent) {
    // Custom dialog rather than QMessageBox::aboutQt: aboutQt wraps the
    // dialog in a modal exec() which Wayland doesn't honour
    // (QTBUG-79126), so OK clicks were silently dropped. Same
    // plain-QPushButton + non-modal pattern as About Ants.
    const QString body = QStringLiteral(
        "<h3>About Qt</h3>"
        "<p>Ants Terminal uses the Qt application framework.</p>"
        "<p><b>Qt runtime:</b> %1<br/>"
        "<b>Qt build:</b> %2</p>"
        "<p>Qt is licensed under multiple licenses including the GNU "
        "LGPL version 3 and the Qt Commercial License.</p>"
        "<p><a href=\"https://www.qt.io/licensing/\">"
        "https://www.qt.io/licensing/</a></p>")
        .arg(QString::fromLatin1(qVersion()),
             QString::fromLatin1(QT_VERSION_STR));

    auto *dlg = makeAboutDialog(parent,
                                QStringLiteral("About Qt"),
                                QStringLiteral("aboutQt"),
                                body);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

}  // namespace AboutDialogs
