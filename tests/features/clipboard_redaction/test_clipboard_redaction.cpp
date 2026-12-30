// Feature-conformance test for tests/features/clipboard_redaction/spec.md.
//
// Locks ANTS-1014 — clipboard-write redaction funnel. Drives the
// pure clipboardguard::sanitize helper across the three Source
// shapes + source-greps terminalwidget.cpp / mainwindow.cpp for
// the absence of raw setText calls and the presence of
// well-classified clipboardguard::writeText sites.
//
// Exit 0 = all invariants hold.

#include "clipboardguard.h"
#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QLineEdit>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include <cstdio>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

namespace {


using ants_test::contains;

void fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
}

void feed(TerminalWidget &w, const std::string &bytes) {
    VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
    parser.feed(bytes.data(), static_cast<int>(bytes.size()));
}

}  // namespace

// INV-11 (ANTS-8108) — OSC 52 writes only from the pane with the focus, unless
// the setting allows it from any.
TEST(ClipboardRedaction, Inv11OnlyTheFocusedPaneWritesTheClipboard) {
    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *pane = new TerminalWidget;
    auto *elsewhere = new QLineEdit;
    layout->addWidget(pane);
    layout->addWidget(elsewhere);
    int blocked = 0;
    QObject::connect(pane, &TerminalWidget::clipboardWriteBlocked, &window, [&blocked] { ++blocked; });
    window.show();
    window.activateWindow();
    const auto focusOn = [](QWidget *w) {
        w->setFocus();
        QElapsedTimer t;
        t.start();
        while (!w->hasFocus() && t.elapsed() < 5000) QCoreApplication::processEvents();
        return w->hasFocus();
    };
    const auto clipboard = [] { return QGuiApplication::clipboard()->text(); };
    clipboardguard::writeText(QStringLiteral("mine"), clipboardguard::Source::Trusted);

    ASSERT_TRUE(focusOn(elsewhere));
    feed(*pane, "\x1b]52;c;dGhlaXJz\x07");   // "theirs"
    feed(*pane, "\x1b]52;c;dGhlaXJz\x07");
    EXPECT_EQ(clipboard(), QStringLiteral("mine"));
    EXPECT_EQ(blocked, 1) << "told once until the pane has the focus again";

    pane->setBackgroundClipboardWrites(true);
    feed(*pane, "\x1b]52;c;YWxsb3dlZA==\x07");   // "allowed"
    EXPECT_EQ(clipboard(), QStringLiteral("allowed"));

    pane->setBackgroundClipboardWrites(false);
    ASSERT_TRUE(focusOn(pane));
    feed(*pane, "\x1b]52;c;dGhlaXJz\x07");
    EXPECT_EQ(clipboard(), QStringLiteral("theirs"));
    EXPECT_EQ(blocked, 1);
    ASSERT_TRUE(focusOn(elsewhere));
    feed(*pane, "\x1b]52;c;bWluZQ==\x07");
    EXPECT_EQ(blocked, 2);
}

TEST(ClipboardRedaction, Main) {
    // INV-1: helper shape exists in the header (we're including
    // it, so a structural check via behavioural drive is enough,
    // but also assert via slurp that the enum class and namespace
    // declarations are present so a refactor doesn't rename the
    // surface from under us).
    {
        const std::string hdr = ants_test::slurpFile(CLIPBOARDGUARD_H);
        if (hdr.empty()) fail("INV-1", "clipboardguard.h not readable");
        if (!contains(hdr, "namespace clipboardguard"))
            fail("INV-1", "namespace clipboardguard missing in header");
        if (!contains(hdr, "enum class Source"))
            fail("INV-1", "enum class Source missing");
        if (!contains(hdr, "Trusted") ||
            !contains(hdr, "UntrustedPty") ||
            !contains(hdr, "UntrustedPlugin"))
            fail("INV-1", "Source enum missing one of Trusted / UntrustedPty / UntrustedPlugin");
        if (!contains(hdr, "sanitize"))
            fail("INV-1", "sanitize free function missing");
    }

    // INV-2: NUL stripping on Trusted.
    {
        QString in;
        in.append(QLatin1Char('a'));
        in.append(QChar(0));
        in.append(QLatin1Char('b'));
        in.append(QChar(0));
        in.append(QLatin1Char('c'));
        const QString out = clipboardguard::sanitize(in, clipboardguard::Source::Trusted);
        if (out != QStringLiteral("abc"))
            fail("INV-2",
                "Trusted sanitise should strip QChar(0) — expected \"abc\"");
    }

    // INV-3: UntrustedPty truncates at 1 MiB.
    {
        const int twoMiB = 2 * 1024 * 1024;
        QString in(twoMiB, QLatin1Char('A'));
        const QString out = clipboardguard::sanitize(
            in, clipboardguard::Source::UntrustedPty);
        if (out.size() != clipboardguard::kUntrustedMaxChars)
            fail("INV-3",
                "UntrustedPty sanitise should cap at 1 MiB");
    }

    // INV-4: UntrustedPlugin applies the same cap.
    {
        const int twoMiB = 2 * 1024 * 1024;
        QString in(twoMiB, QLatin1Char('B'));
        const QString out = clipboardguard::sanitize(
            in, clipboardguard::Source::UntrustedPlugin);
        if (out.size() != clipboardguard::kUntrustedMaxChars)
            fail("INV-4",
                "UntrustedPlugin sanitise should cap at 1 MiB");
    }

    // INV-5: Trusted does NOT truncate.
    {
        const int twoMiB = 2 * 1024 * 1024;
        QString in(twoMiB, QLatin1Char('C'));
        const QString out = clipboardguard::sanitize(
            in, clipboardguard::Source::Trusted);
        if (out.size() != twoMiB)
            fail("INV-5",
                "Trusted sanitise must pass large inputs through unchanged");
    }

    // INV-6: no raw clipboard writes survive in terminalwidget.cpp.
    {
        const std::string src = ants_test::slurpFile(TERMINALWIDGET_CPP);
        if (src.empty()) fail("INV-6", "terminalwidget.cpp not readable");
        if (contains(src, "QApplication::clipboard()->setText("))
            fail("INV-6",
                "raw QApplication::clipboard()->setText( still in terminalwidget.cpp");
    }

    // INV-7: no raw clipboard writes survive in mainwindow.cpp.
    {
        const std::string src = ants_test::slurpMainWindow();
        if (src.empty()) fail("INV-7", "mainwindow.cpp not readable");
        if (contains(src, "QApplication::clipboard()->setText("))
            fail("INV-7",
                "raw QApplication::clipboard()->setText( still in mainwindow.cpp");
    }

    // INV-8: source classification at the two untrusted sites.
    {
        const std::string tw = ants_test::slurpFile(TERMINALWIDGET_CPP);
        const std::string mw = ants_test::slurpMainWindow();
        if (!contains(tw, "Source::UntrustedPty"))
            fail("INV-8",
                "OSC 52 callback in terminalwidget.cpp does not classify as UntrustedPty");
        if (!contains(mw, "Source::UntrustedPlugin"))
            fail("INV-8",
                "Lua plugin clipboard glue in mainwindow.cpp does not classify as UntrustedPlugin");
    }

    // INV-9 (ANTS-6650): the cap never keeps half of a surrogate pair.
    {
        QString in(clipboardguard::kUntrustedMaxChars - 1, QLatin1Char('D'));
        in += QString::fromUcs4(U"\U0001F600x");   // a pair across the cut
        const QString out = clipboardguard::sanitize(
            in, clipboardguard::Source::UntrustedPty);
        if (out.size() != clipboardguard::kUntrustedMaxChars - 1 ||
            (!out.isEmpty() && out.back().isHighSurrogate()))
            fail("INV-9",
                "UntrustedPty sanitise cut a surrogate pair in two");
    }

    // INV-10 (ANTS-6650): the rich copy's setMimeData text goes through
    // sanitize, as a setText copy does.
    {
        const std::string tw = ants_test::slurpFile(TERMINALWIDGET_CPP);
        if (contains(tw, "setMimeData(") &&
            !contains(tw, "clipboardguard::sanitize(selectedText()"))
            fail("INV-10",
                "copySelectionRich puts unsanitised text on the clipboard");
    }

    return;
}

