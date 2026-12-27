// Feature-conformance test for TerminalWidget::mayHoldDraft() — see spec.md.

#include "terminalwidget.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QKeyEvent>

namespace {

void press(TerminalWidget &w, int key, const QString &text = {}, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QKeyEvent down(QEvent::KeyPress, key, mods, text);
    QCoreApplication::sendEvent(&w, &down);
}

struct Typed {
    TerminalWidget w;
    Typed() {
        w.setPtyCaptureForTest([](const QByteArray &) {});
        press(w, Qt::Key_A, "a");
    }
};

}  // namespace

TEST(TerminalDraft, Inv1TypingMakesADraftAndEnterEndsIt) {
    TerminalWidget fresh;
    fresh.setPtyCaptureForTest([](const QByteArray &) {});
    EXPECT_FALSE(fresh.mayHoldDraft());
    press(fresh, Qt::Key_Control, {}, Qt::ControlModifier);
    press(fresh, Qt::Key_Escape, "\x1b");
    press(fresh, Qt::Key_Backtab, {}, Qt::ShiftModifier);
    EXPECT_FALSE(fresh.mayHoldDraft());

    Typed t;
    EXPECT_TRUE(t.w.mayHoldDraft());
    press(t.w, Qt::Key_Escape, "\x1b");
    EXPECT_TRUE(t.w.mayHoldDraft());
    press(t.w, Qt::Key_Return, "\r", Qt::ShiftModifier);
    EXPECT_TRUE(t.w.mayHoldDraft()) << "Shift+Enter starts a new line of it";
    press(t.w, Qt::Key_Return, "\r");
    EXPECT_FALSE(t.w.mayHoldDraft());
    Typed u;
    press(u.w, Qt::Key_C, "\x03", Qt::ControlModifier);
    EXPECT_FALSE(u.w.mayHoldDraft());
}

TEST(TerminalDraft, Inv2APasteIsADraftUnlessSent) {
    TerminalWidget w;
    w.setPtyCaptureForTest([](const QByteArray &) {});
    w.sendToPty("typed by Ants");
    EXPECT_FALSE(w.mayHoldDraft());
    w.pasteToTerminal("Yes", /*submitAfter=*/true);
    EXPECT_FALSE(w.mayHoldDraft());
    w.pasteToTerminal("half a message");
    EXPECT_TRUE(w.mayHoldDraft());
}

TEST(TerminalDraft, Inv3KeysForAPromptAreNoDraft) {
    TerminalWidget w;
    w.setPtyCaptureForTest([](const QByteArray &) {});
    w.markClaudeQuestionPending();
    press(w, Qt::Key_1, "1");
    EXPECT_FALSE(w.mayHoldDraft());
    Typed t;
    t.w.markClaudeQuestionPending();
    press(t.w, Qt::Key_Return, "\r");
    EXPECT_TRUE(t.w.mayHoldDraft()) << "the draft is still behind the prompt";
}
