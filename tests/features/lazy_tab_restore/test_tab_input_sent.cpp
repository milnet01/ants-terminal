// ANTS-5729 — what counts as input to a tab's shell. Contract:
// docs/specs/ANTS-5225-lazy-tab-restore.md INV-12. Apart from
// test_lazy_tab_restore.cpp because it needs a TerminalWidget.

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QFileInfo>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QString>

#include <cstring>
#include <string>

// INV-12 — only input counts as use; what the terminal reports by itself does not.
TEST(TabInputSent, Inv12OnlyInputCountsAsUse) {
    const auto grown = [](const char *modes, const auto &act) {
        TerminalWidget w;
        w.resize(640, 240);
        QByteArray sent;
        w.setPtyCaptureForTest([&sent](const QByteArray &d) { sent += d; });
        VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
        parser.feed(modes, static_cast<int>(std::strlen(modes)));
        act(w);
        EXPECT_FALSE(sent.isEmpty()) << "nothing reached the shell, so the case proves nothing";
        return w.screenUsed();
    };
    EXPECT_FALSE(grown("\x1b[c", [](TerminalWidget &) {})) << "a query reply";
    EXPECT_FALSE(grown("\x1b[?1004h", [](TerminalWidget &w) {
        QFocusEvent in(QEvent::FocusIn);
        QCoreApplication::sendEvent(&w, &in);
    })) << "a focus report";
    EXPECT_FALSE(grown("\x1b[?1000h\x1b[?1006h", [](TerminalWidget &w) {
        const QPointF at(2, 2);
        QMouseEvent ev(QEvent::MouseButtonDblClick, at, w.mapToGlobal(at),
                       Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&w, &ev);
    })) << "a mouse report";
    EXPECT_TRUE(grown("", [](TerminalWidget &w) {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QCoreApplication::sendEvent(&w, &key);
    })) << "a typed key";
    EXPECT_TRUE(grown("", [](TerminalWidget &w) { w.sendToPty("ls\n"); })) << "a sent command";
    // Output that has scrolled away counts too: a log follower nobody types in.
    const auto afterLines = [](int lines) {
        TerminalWidget w;
        w.resize(640, 240);
        VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
        const QByteArray text = QByteArray("log line\r\n").repeated(lines);
        parser.feed(text.constData(), static_cast<int>(text.size()));
        return w.screenUsed();
    };
    EXPECT_FALSE(afterLines(1)) << "a banner";
    EXPECT_TRUE(afterLines(300)) << "more output than the screen holds";
    // A paste goes to the shell by a path of its own.
    const std::string paste = ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpFile(
            (QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
             + QStringLiteral("/../../../src/terminalwidget.cpp")).toStdString())),
        "void TerminalWidget::performPaste(");
    ASSERT_NE(paste.find("\"writePaste\""), std::string::npos);
    EXPECT_NE(paste.find("m_inputSent = true;"), std::string::npos) << "a paste";
}
