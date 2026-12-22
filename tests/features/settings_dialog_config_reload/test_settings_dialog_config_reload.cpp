// Feature-conformance test for spec.md —
//
// Invariant 1 — onConfigFileChanged invalidates m_settingsDialog.
// Invariant 2 — an open/visible dialog is closed on reload.
// Invariant 3 — destruction uses deleteLater, not raw delete.
// Invariant 4 — invalidation lives only in onConfigFileChanged.
//
// Source-grep only. MainWindow is far too heavy to instantiate here —
// it wires a PTY, builds the tab bar, wires a dozen dialogs; the
// feature under test is a five-line invalidation block that is
// structurally obvious from the source. A grep that fires on the
// absence of the right tokens (or the presence of the wrong ones)
// is both sufficient and much cheaper than a MainWindow harness.

#include "../../_support/expect.h"

#include <QCoreApplication>
#include <QFile>
#include <QString>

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

    // Invariant 1 — cache is nulled.
    expect(onCfgBody.contains(
               QStringLiteral("m_settingsDialog = nullptr")),
           "I1/cache-nulled-in-onConfigFileChanged",
           QStringLiteral("onConfigFileChanged must set "
                          "m_settingsDialog = nullptr after reload"));

    // Invariant 2 — if visible, close first.
    expect(onCfgBody.contains(QStringLiteral("isVisible()")) &&
               onCfgBody.contains(QStringLiteral("->close()")),
           "I2/visible-dialog-closed-before-delete",
           QStringLiteral("onConfigFileChanged must call isVisible() + "
                          "->close() before scheduling deletion"));

    // Invariant 3 — deleteLater, not raw delete.
    expect(onCfgBody.contains(
               QStringLiteral("m_settingsDialog->deleteLater()")),
           "I3/uses-deleteLater");
    expect(!onCfgBody.contains(
               QStringLiteral("delete m_settingsDialog")),
           "I3/no-raw-delete",
           QStringLiteral("onConfigFileChanged must not use raw "
                          "`delete m_settingsDialog` — deleteLater() "
                          "only"));

    // Invariant 4 — no other function in this file clears the cache.
    // The dialog's own `finished` signal does *not* clear the pointer
    // (see mainwindow.cpp:1578-1580) — it only refocuses the terminal.
    // So a second `m_settingsDialog = nullptr` anywhere else would be
    // unexpected, likely a mistaken paste, and we call it out.
    int count = 0;
    int pos = 0;
    const QString needle = QStringLiteral("m_settingsDialog = nullptr");
    while ((pos = src.indexOf(needle, pos)) >= 0) {
        ++count;
        pos += needle.size();
    }
    expect(count == 1,
           "I4/invalidation-scoped-to-onConfigFileChanged",
           QStringLiteral("expected exactly 1 site nulling "
                          "m_settingsDialog (onConfigFileChanged), "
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
