#pragma once

// ANTS-1050: pure-logic helper that decides whether a Close event on
// `watched` should trigger a deferred focus-restore to the active
// terminal. Lives in its own header so the feature test
// (tests/features/dialog_close_focus_return/) can include and drive
// it without pulling in mainwindow.h's transitive Ants-headers
// blast radius. See spec INV-2 / 2a-d.

#include <QApplication>
#include <QCursor>
#include <QDialog>
#include <QEvent>
#include <QObject>
#include <QPointer>
#include <QWidget>

namespace dialogfocus {

// Returns true iff a refocus to the active terminal is warranted:
//   * event is non-null AND event->type() == QEvent::Close
//   * watched is a QDialog subclass
//   * after this dialog closes, no other QDialog is still visible
//     (so a stacked-dialog close doesn't refocus through the
//     remaining dialog).
//
// ANTS-6536 — Qt counts a minimised window as visible, and every chromed
// dialog can be minimised; one sitting in the taskbar must not hold the
// terminal's input or focus.
inline bool isDialogOnScreen(const QDialog *d) {
    return d->isVisible() && !d->isMinimized();
}

// ANTS-7409 — the user is in a menu: a popup is open, or the cursor is over
// a QMenu or QMenuBar. Qt moves focus as the cursor crosses menu items, and
// taking it back to the terminal then wipes the menu bar's highlight
// (2026-04-19). The menu bar is not a popup, so activePopupWidget() misses it.
inline bool menuEngaged() {
    if (QApplication::activePopupWidget()) return true;
    for (QWidget *w = QApplication::widgetAt(QCursor::pos()); w; w = w->parentWidget()) {
        if (w->inherits("QMenu") || w->inherits("QMenuBar")) return true;
    }
    return false;
}

// ANTS-7409 — a visible top-level QDialog other than `except`. Visibility,
// not activeWindow(): show() sets it at once, while activation can land a
// loop iteration later. A minimised dialog counts here.
inline bool visibleDialogBesides(const QWidget *except) {
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (w == except || !w->isVisible()) continue;
        if (w->inherits("QDialog")) return true;
    }
    return false;
}

inline bool shouldRefocusOnDialogClose(QObject *watched, QEvent *event) {
    if (!event || event->type() != QEvent::Close) return false;
    auto *dlg = qobject_cast<QDialog *>(watched);
    if (!dlg) return false;
    // Stacked-dialog case: another QDialog is still visible after
    // this one closes — skip the refocus so the still-open dialog
    // isn't robbed of focus mid-keystroke. We exclude `dlg` itself
    // from the visibility check since QDialog::isVisible is still
    // true at the moment Close fires (the actual hide happens in
    // the Close handler chain).
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget *w : tops) {
        if (w == dlg) continue;
        auto *other = qobject_cast<QDialog *>(w);
        if (other && isDialogOnScreen(other)) return false;
    }
    return true;
}

// ANTS-1051: pseudo-modal blocking. Returns true iff the event
// should be SUPPRESSED — i.e. it's a mouse/key/wheel event landing
// outside any visible QDialog's tree. The 0.7.50 commit made all
// dialogs non-modal to dodge QTBUG-79126 (frameless+translucent
// parent + setModal(true) dropped the About dialog's clicks on
// Wayland; a modal QMessageBox over the same parent takes them on
// KWin 6.8 with Qt 6.12, ANTS-6633); this
// helper restores the click-blocking-on-the-parent semantics
// manually.
//
// Returns true iff:
//   * event is non-null AND event->type() is one of
//     MouseButtonPress, MouseButtonRelease, MouseButtonDblClick,
//     Wheel, KeyPress, KeyRelease (the full mouse-and-keyboard
//     interactive set; KeyRelease pairs with KeyPress to prevent
//     Qt modifier-state desync), AND
//   * at least one QDialog is visible among the top-level widgets,
//     AND
//   * watched is a QWidget that is neither the dialog itself nor a
//     descendant of any visible dialog. Qt's QWidget::isAncestorOf
//     is strict (a widget is not its own ancestor), so the explicit
//     `watched == d` short-circuit is required to allow clicks on
//     the dialog's own frame.
inline bool shouldSuppressEventForDialog(QObject *watched, QEvent *event) {
    if (!event || !watched) return false;
    const QEvent::Type t = event->type();
    if (t != QEvent::MouseButtonPress &&
        t != QEvent::MouseButtonRelease &&
        t != QEvent::MouseButtonDblClick &&
        t != QEvent::Wheel &&
        t != QEvent::KeyPress &&
        t != QEvent::KeyRelease) {
        return false;
    }
    auto *target = qobject_cast<QWidget *>(watched);
    if (!target) return false;

    // ANTS-1238 — a Qt::Popup window (QComboBox dropdown,
    // QMenu context menu, color-picker popup, ...) is its own
    // top-level widget. QWidget::isAncestorOf stops walking at
    // window boundaries, so the popup's contents read as "outside"
    // any visible dialog's tree even when the popup was opened
    // FROM inside that dialog. Without this short-circuit, clicks
    // on combo items / menu items inside a dialog were being
    // swallowed by the pseudo-modal blocker. The popup tree is
    // transient and always belongs to whatever widget invoked it,
    // so allowing its events through is safe.
    if (QWidget *popup = QApplication::activePopupWidget()) {
        if (target == popup || popup->isAncestorOf(target)) {
            return false;
        }
    }

    // Walk top-level widgets once and count visible dialogs;
    // also check whether `target` is inside any of them.
    bool anyDialogVisible = false;
    const QWidgetList tops = QApplication::topLevelWidgets();
    for (QWidget *w : tops) {
        auto *d = qobject_cast<QDialog *>(w);
        if (!d || !isDialogOnScreen(d)) continue;
        anyDialogVisible = true;
        if (target == d || d->isAncestorOf(target)) {
            // target is inside this dialog's tree — allow.
            return false;
        }
    }
    return anyDialogVisible;
}

// ANTS-7331 — the dialogs shown and not yet hidden, so the pseudo-modal
// check walks every top-level widget only while one may be visible. Unlike
// the helpers above it keeps state; MainWindow holds one.
class ShownDialogs {
public:
    // A dialog already on screen when the tracker is made counts too.
    ShownDialogs() {
        for (QWidget *w : QApplication::topLevelWidgets())
            if (auto *d = qobject_cast<QDialog *>(w); d && d->isVisible()) m_dialogs.append(d);
    }
    // Call from an application-wide event filter, which sees every Show.
    void note(QObject *watched, const QEvent *event) {
        if (event->type() != QEvent::Show) return;
        auto *d = qobject_cast<QDialog *>(watched);
        if (d && d->isWindow() && !m_dialogs.contains(d)) m_dialogs.append(d);
    }
    // False only when no dialog is visible: Qt marks a dialog visible before
    // it sends Show, so every visible one is listed; hidden or deleted ones
    // drop out. A minimised dialog stays listed; the helpers above decide it.
    bool mayHaveDialog() {
        m_dialogs.removeIf([](const QPointer<QDialog> &d) {
            const QDialog *dialog = d.data();   // read once: the guard can clear
            return !dialog || !dialog->isVisible();
        });
        return !m_dialogs.isEmpty();
    }

private:
    QList<QPointer<QDialog>> m_dialogs;
};

}  // namespace dialogfocus
