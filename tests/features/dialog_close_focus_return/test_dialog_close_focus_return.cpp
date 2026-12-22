// Feature-conformance test for tests/features/dialog_close_focus_return/spec.md.
//
// Locks ANTS-1050 — auto-return focus to terminal when any dialog
// closes. Drives dialogfocus::shouldRefocusOnDialogClose (pure static
// helper) on synthetic QDialog/QWidget instances + source-greps for
// the qApp filter installation, the eventFilter dispatch, the
// deferred-dispatch primitive, and the null-guard.
//
// Exit 0 = all invariants hold.

#include "dialogfocus.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDialog>
#include <QEvent>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <cstdio>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

void fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
}

}  // namespace

TEST(DialogCloseFocusReturn, Main) {    const std::string source = ants_test::slurpMainWindow();
    const std::string focusHdr = ants_test::slurpFile(DIALOGFOCUS_H);
    if (source.empty()) fail("INV-1", "mainwindow.cpp not readable");
    if (focusHdr.empty()) fail("INV-2", "dialogfocus.h not readable");

    // INV-1: qApp->installEventFilter(this) in MainWindow's
    // constructor. We confirm the call exists; parsing the
    // constructor body precisely is brittle, so source-grep for
    // the literal call form.
    if (!contains(source, "qApp->installEventFilter(this)") &&
        !contains(source, "QApplication::instance()->installEventFilter(this)"))
        fail("INV-1", "qApp->installEventFilter(this) not found");

    // INV-2: pure-logic helper signature exists in dialogfocus.h.
    if (!contains(focusHdr, "namespace dialogfocus") ||
        !contains(focusHdr,
            "shouldRefocusOnDialogClose(QObject *watched, QEvent *event)"))
        fail("INV-2",
            "shouldRefocusOnDialogClose free function missing in dialogfocus.h");

    // INV-2a: positive case — Close on a visible QDialog with no
    // other dialog visible.
    {
        auto *dlg = new QDialog;
        dlg->show();
        // Make sure the dialog had a paint cycle so isVisible() is true.
        QApplication::processEvents();
        QCloseEvent ev;
        const bool got = dialogfocus::shouldRefocusOnDialogClose(dlg, &ev);
        delete dlg;
        if (!got)
            fail("INV-2a",
                "Close on lone visible QDialog should refocus");
    }

    // INV-2b: non-QDialog widget — Close should NOT refocus.
    {
        auto *plain = new QWidget;
        plain->show();
        QApplication::processEvents();
        QCloseEvent ev;
        const bool got = dialogfocus::shouldRefocusOnDialogClose(plain, &ev);
        delete plain;
        if (got)
            fail("INV-2b",
                "Close on non-QDialog widget must NOT refocus");
    }

    // INV-2c: stacked-dialog case — another QDialog still visible.
    {
        auto *a = new QDialog;
        auto *b = new QDialog;
        a->show();
        b->show();
        QApplication::processEvents();
        QCloseEvent ev;
        const bool got = dialogfocus::shouldRefocusOnDialogClose(b, &ev);
        delete a;
        delete b;
        if (got)
            fail("INV-2c",
                "Close on B while A still visible must NOT refocus");
    }

    // INV-2d: non-Close events on a QDialog return false.
    {
        auto *dlg = new QDialog;
        dlg->show();
        QApplication::processEvents();
        const QEvent::Type sampleTypes[] = {
            QEvent::Show,
            QEvent::Hide,
            QEvent::MouseButtonPress,
            QEvent::KeyPress,
            QEvent::FocusIn,
        };
        for (auto t : sampleTypes) {
            QEvent ev(t);
            if (dialogfocus::shouldRefocusOnDialogClose(dlg, &ev)) {
                ADD_FAILURE() << "[INV-2d] event type " << static_cast<int>(t)
                              << " should not refocus";
            }
        }
        delete dlg;
    }

    // INV-2e: defensive null checks.
    {
        QCloseEvent ev;
        if (dialogfocus::shouldRefocusOnDialogClose(nullptr, &ev))
            fail("INV-2", "nullptr watched should not refocus");
        auto *dlg = new QDialog;
        dlg->show();
        QApplication::processEvents();
        if (dialogfocus::shouldRefocusOnDialogClose(dlg, nullptr)) {
            fail("INV-2", "nullptr event should not refocus");
        }
        delete dlg;
    }

    // INV-3 to INV-6 read the eventFilter body, comments stripped: each token
    // also appears elsewhere in MainWindow.
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::stripComments(source), "bool MainWindow::eventFilter(");
    if (body.empty()) fail("INV-3", "could not locate the eventFilter body");

    // INV-3: deferred-dispatch primitive used inside eventFilter.
    if (!contains(body, "QTimer::singleShot(0") &&
        !contains(body, "QMetaObject::invokeMethod") )
        fail("INV-3",
            "no deferred-dispatch primitive (singleShot(0) or invokeMethod)");

    // INV-4: focusedTerminal() invoked inside the deferred lambda.
    // We don't precisely scope to the lambda; check that the
    // eventFilter body references both shouldRefocusOnDialogClose
    // (the gate) and focusedTerminal() (the resolution).
    if (!contains(body, "shouldRefocusOnDialogClose"))
        fail("INV-4",
            "eventFilter body does not invoke shouldRefocusOnDialogClose");
    if (!contains(body, "focusedTerminal()"))
        fail("INV-4",
            "eventFilter body does not resolve focusedTerminal()");

    // INV-5: null-guard on the resolved terminal pointer. The
    // pattern is `if (auto *t = self->focusedTerminal()) ...` or
    // similar — assert the function body contains both
    // focusedTerminal() AND a `setFocus` call gated on a non-null
    // pointer. We approximate this by requiring `if` and
    // `focusedTerminal()` and `setFocus` all appear inside the
    // eventFilter body region.
    if (!contains(body, "focusedTerminal()") ||
        !contains(body, "setFocus") ||
        !contains(body, "if "))
        fail("INV-5",
            "eventFilter body missing null-guarded setFocus pattern");

    // INV-6: one eventFilter override carries both the Close branch and the
    // ANTS-1051 mouse/key branch, each through its dialogfocus helper.
    if (!contains(body, "shouldRefocusOnDialogClose(") ||
        !contains(body, "shouldSuppressEventForDialog("))
        fail("INV-6",
            "eventFilter body missing the Close or the mouse/key branch");

    std::fprintf(stderr, "OK — dialog close focus-return INVs hold.\n");
    return;
}


