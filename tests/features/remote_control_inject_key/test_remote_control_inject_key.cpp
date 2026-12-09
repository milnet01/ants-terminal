// ANTS-7307 — inject-key offers its chord to the shortcut map first, as real
// key input does, so a window's QAction fires. Behavioural: a real window with
// a bound action, driven through RemoteControl::cmdInjectKey. See spec.md.

#include <gtest/gtest.h>

#include <QAction>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequence>
#include <QLineEdit>
#include <QSignalSpy>
#include <QTest>
#include <QWidget>

#include "remotecontrol.h"

namespace {

// A window with a focused line edit and an action bound to Ctrl+Shift+F.
struct Window {
    QWidget win;
    QLineEdit *edit = new QLineEdit(&win);
    QAction *find = new QAction(&win);
    Window() {
        find->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F));
        win.addAction(find);
        win.show();
        win.activateWindow();
        edit->setFocus();
    }
};

}  // namespace

TEST(RemoteControlInjectKey, Inv1ChordTriggersAWindowShortcut) {
    Window w;
    ASSERT_TRUE(QTest::qWaitForWindowActive(&w.win));
    QSignalSpy fired(w.find, &QAction::triggered);
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdInjectKey(QJsonObject{
        {QStringLiteral("key"), int(Qt::Key_F)},
        {QStringLiteral("modifiers"),
         QJsonArray{QStringLiteral("ctrl"), QStringLiteral("shift")}}}).object();
    QCoreApplication::processEvents();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << r.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(1, fired.count()) << "Ctrl+Shift+F did not reach the window's shortcut";
}

TEST(RemoteControlInjectKey, Inv2UnboundKeyReachesTheFocusWidget) {
    Window w;
    ASSERT_TRUE(QTest::qWaitForWindowActive(&w.win));
    QSignalSpy fired(w.find, &QAction::triggered);
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdInjectKey(QJsonObject{
        {QStringLiteral("key"), int(Qt::Key_A)},
        {QStringLiteral("text"), QStringLiteral("a")}}).object();
    QCoreApplication::processEvents();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(QStringLiteral("a"), w.edit->text());
    EXPECT_EQ(0, fired.count());
}
