// ANTS-6654 — Kitty keyboard protocol: text keys with modifiers.
// Contract: tests/features/kitty_key_text_encoding/spec.md.

#include <gtest/gtest.h>

#include <QByteArray>
#include <QKeyEvent>
#include <QString>

#include <string>

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

namespace {

struct Harness {
    TerminalWidget w;
    VtParser parser{[this](const VtAction &a) { w.grid()->processAction(a); }};

    explicit Harness(int flags) {
        const std::string push = "\x1B[>" + std::to_string(flags) + "u";
        parser.feed(push.data(), static_cast<int>(push.size()));
    }

    QByteArray key(int k, Qt::KeyboardModifiers mods, const QString &text = {}) {
        QKeyEvent ev(QEvent::KeyPress, k, mods, text);
        return w.encodeKey(&ev);
    }
};

}  // namespace

// INV-1
TEST(KittyKeyTextEncoding, CtrlLetterUnderDisambiguate) {
    Harness h(1);
    ASSERT_EQ(h.w.grid()->kittyKeyFlags(), 1);
    EXPECT_EQ(h.key(Qt::Key_A, Qt::ControlModifier, QStringLiteral("\x01")),
              QByteArray("\x1B[97;5u"));
    EXPECT_EQ(h.key(Qt::Key_A, Qt::ControlModifier | Qt::AltModifier,
                    QStringLiteral("\x01")),
              QByteArray("\x1B[97;7u"));
}

// INV-2
TEST(KittyKeyTextEncoding, CtrlLetterUnderAllKeys) {
    Harness h(8);
    ASSERT_EQ(h.w.grid()->kittyKeyFlags(), 8);
    EXPECT_EQ(h.key(Qt::Key_A, Qt::ControlModifier, QStringLiteral("\x01")),
              QByteArray("\x1B[97;5u"));
    EXPECT_EQ(h.key(Qt::Key_A, Qt::NoModifier, QStringLiteral("a")),
              QByteArray("\x1B[97u"));
}

// INV-3
TEST(KittyKeyTextEncoding, ShiftAloneIsText) {
    Harness h(1);
    EXPECT_EQ(h.key(Qt::Key_A, Qt::ShiftModifier, QStringLiteral("A")), QByteArray("A"));
    EXPECT_EQ(h.key(Qt::Key_A, Qt::AltModifier, QStringLiteral("a")),
              QByteArray("\x1B[97;3u"));
}

// INV-6
TEST(KittyKeyTextEncoding, ACharacterPastTheFirstPlaneIsOneCode) {
    Harness h(8);
    EXPECT_EQ(h.key(0, Qt::NoModifier, QString::fromUtf8("\xf0\x9f\x98\x80")),
              QByteArray("\x1B[128512u"));
}

// INV-4
TEST(KittyKeyTextEncoding, ModifiedEnterTabBackspaceUnderDisambiguate) {
    Harness h(1);
    EXPECT_EQ(h.key(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r")), QByteArray("\r"));
    EXPECT_EQ(h.key(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t")), QByteArray("\t"));
    EXPECT_EQ(h.key(Qt::Key_Return, Qt::ControlModifier, QStringLiteral("\r")),
              QByteArray("\x1B[13;5u"));
    EXPECT_EQ(h.key(Qt::Key_Backtab, Qt::ShiftModifier), QByteArray("\x1B[9;2u"));
    EXPECT_EQ(h.key(Qt::Key_Backspace, Qt::AltModifier), QByteArray("\x1B[127;3u"));
}

// INV-5
TEST(KittyKeyTextEncoding, OnlyImplementedFlagsAreKept) {
    Harness h(31);
    EXPECT_EQ(h.w.grid()->kittyKeyFlags(), 9);
    const std::string set = "\x1B[=31;1u";
    h.parser.feed(set.data(), static_cast<int>(set.size()));
    EXPECT_EQ(h.w.grid()->kittyKeyFlags(), 9);
}
