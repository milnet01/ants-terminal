// Feature-conformance test for spec.md —
//
// Invariant 1 — onConfigFileChanged invalidates m_settingsDialog.
// Invariant 2 — an open/visible dialog stays, and is dropped when it closes.
// Invariant 3 — destruction uses deleteLater, not raw delete.
// Invariant 4 — invalidation lives only in dropSettingsDialog.
//
// Main greps the source: the invalidation block is a few lines, and tokens
// that are missing or wrong show there. The Cancel test opens a real window.

#include "../../_support/expect.h"
#include "../../_support/window_sandbox.h"
#include "elidedlabel.h"
#include "mainwindow.h"
#include "settingsdialog.h"
#include "workflowpack.h"
#include <QAction>
#include <QLabel>
#include <QSpinBox>

#include <QCoreApplication>
#include <QFile>
#include <QString>

#include <algorithm>
#include <cstdio>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
ANTS_TEST_SCOPE();

namespace {



// Return the substring of `src` between the first line starting with
// `signature` and the matching `^}` line below it. Used to scope a
// grep to the body of a specific function.
QString extractFunctionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return {};
    // Scan forward for a line starting with "}" at column 0.
    int pos = src.indexOf(QStringLiteral("\n}"), start);
    if (pos < 0) return {};
    return src.mid(start, pos - start + 2);
}

}  // namespace

static int runMain() {
    expect_reset();
    // QCoreApplication is owned by bundle_main (ANTS-1217); this helper
    // takes no argc/argv since it doesn't need to forward to Qt.
    const QString src = QString::fromStdString(ants_test::slurpMainWindow());
    if (src.isEmpty()) {
        std::fprintf(stderr, "[FAIL] source-open: cannot read the MainWindow sources\n");
        return 1;
    }

    const QString onCfgBody = extractFunctionBody(src,
        QStringLiteral("void MainWindow::onConfigFileChanged"));
    expect(!onCfgBody.isEmpty(),
           "precondition/onConfigFileChanged-located",
           QStringLiteral("could not locate onConfigFileChanged in the MainWindow sources"));

    // Invariant 1 — a hidden dialog is dropped.
    const QString retireBody = extractFunctionBody(src,
        QStringLiteral("void MainWindow::retireSettingsDialog"));
    expect(onCfgBody.contains(QStringLiteral("retireSettingsDialog();")),
           "I1/onConfigFileChanged-retires-the-dialog");
    expect(retireBody.contains(QStringLiteral(
               "!m_settingsDialog->isVisible()) dropSettingsDialog();")),
           "I1/hidden-dialog-dropped-by-retireSettingsDialog");

    // Invariant 2 — an open one is left alone, and dropped when it closes.
    expect(!onCfgBody.contains(QStringLiteral("->close()"))
               && !retireBody.contains(QStringLiteral("->close()"))
               && retireBody.contains(QStringLiteral("m_settingsDialogStale =")),
           "I2/visible-dialog-left-open");
    expect(src.contains(QStringLiteral("if (m_settingsDialogStale || result == QDialog::Rejected) dropSettingsDialog();")),
           "I2/stale-dialog-dropped-on-finish");

    // Invariant 3 — deleteLater, not raw delete.
    const QString dropBody = extractFunctionBody(src,
        QStringLiteral("void MainWindow::dropSettingsDialog"));
    expect(dropBody.contains(
               QStringLiteral("m_settingsDialog->deleteLater()")),
           "I3/uses-deleteLater");
    expect(!src.contains(
               QStringLiteral("delete m_settingsDialog")),
           "I3/no-raw-delete",
           QStringLiteral("no raw `delete m_settingsDialog` — "
                          "deleteLater() only"));

    // Invariant 4 — no other function in this file clears the cache.
    // A second `m_settingsDialog = nullptr` anywhere else would be
    // unexpected, likely a mistaken paste, and we call it out.
    int count = 0;
    int pos = 0;
    const QString needle = QStringLiteral("m_settingsDialog = nullptr");
    while ((pos = src.indexOf(needle, pos)) >= 0) {
        ++count;
        pos += needle.size();
    }
    expect(count == 1,
           "I4/invalidation-scoped-to-dropSettingsDialog",
           QStringLiteral("expected exactly 1 site nulling "
                          "m_settingsDialog (dropSettingsDialog), "
                          "found %1").arg(count));

    // Invariant 5 (ANTS-6173) — one function re-applies the settings, and
    // both reload paths call it.
    const QString shared = extractFunctionBody(src,
        QStringLiteral("void MainWindow::reapplyConfig"));
    // Brace-matched: the handler is an indented lambda, so no column-0 "}"
    // ends it.
    const QString applyBody = QString::fromStdString(ants_test::slurpFunctionBody(
        src.toStdString(), "&SettingsDialog::settingsChanged, this, [this]()"));
    expect(!shared.isEmpty() && !applyBody.isEmpty(),
           "I5/bodies-located",
           QStringLiteral("reapplyConfig or the settingsChanged handler not found"));
    expect(onCfgBody.contains(QStringLiteral("reapplyConfig()"))
               && applyBody.contains(QStringLiteral("reapplyConfig()")),
           "I5/both-paths-call-reapplyConfig",
           QStringLiteral("onConfigFileChanged and the settingsChanged "
                          "handler must both call reapplyConfig()"));
    for (const char *step : {"mcp::setHintLatchEnabled(", "setContextWindowTokens(",
                             "applyFontSizeToAll(", "applyConfigToTerminal(",
                             "setTabToolTip(", "wireQuakeHotkey()",
                             "PluginEvent::WindowConfigReloaded", "setMcpEnabled(",
                             "mcp_orientation::uninstall()"}) {
        const QString stepText = QString::fromLatin1(step);
        expect(shared.contains(stepText), "I5/reapplyConfig-step",
               QStringLiteral("reapplyConfig lacks %1").arg(stepText));
        expect(!onCfgBody.contains(stepText) && !applyBody.contains(stepText),
               "I5/step-not-repeated-in-a-caller",
               QStringLiteral("%1 is written out in a caller again").arg(stepText));
    }

    // Sanity: the cached-dialog construction site is still at its
    // expected shape — if this shifts, the invariants above are
    // checking an obsolete pattern.
    expect(src.contains(
               QStringLiteral("new SettingsDialog(&m_config, this)")),
           "sanity/dialog-still-caches-m_config-pointer",
           QStringLiteral("the fix assumes SettingsDialog is cached "
                          "with `&m_config`; if that changed, this "
                          "test needs rewriting"));

    return expect_finish();
}

TEST(SettingsDialogConfigReload, Main) {
    ASSERT_EQ(0, runMain());
}

// Invariant 4 — a cancelled value is not there to be saved by a later OK.
TEST(SettingsDialogConfigReload, CancelForgetsWhatWasChanged) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    MainWindow w;
    QAction *open = nullptr;
    for (auto *action : w.findChildren<QAction *>())
        if (action->text() == QLatin1String("&Preferences...")) open = action;
    ASSERT_NE(open, nullptr);
    const auto days = [&w] { return w.findChild<QSpinBox *>(QStringLiteral("sessionLogKeepDays")); };

    open->trigger();
    ASSERT_NE(days(), nullptr);
    days()->setValue(7);
    w.findChild<SettingsDialog *>()->reject();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    // A plugin switch still running then tells its result in the window.
    auto *pack = w.findChild<WorkflowPackSwitch *>();
    ASSERT_NE(pack, nullptr);
    emit pack->finished(false, QStringLiteral("It did not turn on."));
    const auto labels = w.findChildren<QLabel *>();
    EXPECT_TRUE(std::any_of(labels.begin(), labels.end(), [](const QLabel *l) {
        const auto *line = dynamic_cast<const ElidedLabel *>(l);
        return line && line->fullText() == QLatin1String("It did not turn on.");
    }));
    open->trigger();
    ASSERT_NE(days(), nullptr);
    EXPECT_EQ(days()->value(), 30);
}
